/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_comptime_settle.inc.c - Evaluated functions give their value
 *
 * KEY CONCEPT:
 *   A closed comptime expression is a private function without parameters.
 *   Once evaluated, its body becomes the value and a return. Its callers, its
 *   signature and every other function stay as they were checked.
 */
static XrXirStatus settle_literal(XrXirArtifact *artifact, const XirSettledValue *value, int64_t *immediate) {
    XrXirDeclarations *declarations = (XrXirDeclarations *) artifact->module.declarations;
    XrXirStatus status = XR_XIR_OK;
    uint32_t count = declarations->literal_count;
    if (count == UINT32_MAX || value->length > UINT32_MAX) return XR_XIR_BUDGET;
    XrXirLiteral *literals = xir_compile_calloc(&artifact->context, (size_t) count + 1, sizeof(*literals), &status);
    if (!literals) return status;
    char *bytes = copy_bytes(&artifact->context, value->bytes, value->length, &status);
    if (value->length && !bytes) {
        xr_compile_resources_free(literals);
        return status;
    }
    if (count) memcpy(literals, declarations->literals, (size_t) count * sizeof(*literals));
    literals[count] = (XrXirLiteral) {bytes, (uint32_t) value->length};
    xr_compile_resources_free((void *) declarations->literals);
    declarations->literals = literals;
    declarations->literal_count = count + 1;
    *immediate = count;
    return XR_XIR_OK;
}

static bool settle_contract(XrXirProvenance *provenance, uint32_t function) {
    if (!provenance) return true;
    if (provenance->kind != XR_XIR_EVIDENCE_TEMPLATE || function >= provenance->contract_count) return false;
    XrXirFunctionEffectContract *contract = &provenance->contracts[function];
    xr_compile_resources_free((void *) contract->values);
    xr_compile_resources_free((void *) contract->bindings);
    contract->values = NULL;
    contract->bindings = NULL;
    contract->value_count = contract->binding_count = 0;
    return true;
}

/* The type arguments belonged to the calls of the evaluated body. */
static void settle_type_arguments(XrXirArtifact *artifact, uint32_t function) {
    if (!artifact->module.generics) return;
    XrXirGeneric *generic = (XrXirGeneric *) &artifact->module.generics[function];
    xr_compile_resources_free((void *) generic->arguments);
    generic->arguments = NULL;
    generic->argument_count = 0;
}

XR_FUNC XrXirStatus xir_artifact_settle(XrXirArtifact *artifact, const XirSettledValue *value) {
    if (!artifact || !value || artifact->module.stage != XR_XIR_CHECKED || !artifact->module.declarations ||
        value->function >= artifact->module.function_count) return XR_XIR_BAD_STRUCTURE;
    XrXirFunction *function = (XrXirFunction *) &artifact->module.functions[value->function];
    bool string = function->result == XR_XIR_STRING, unit = function->result == XR_XIR_UNIT;
    if (function->parameter_count || value->type != function->result ||
        (!string && !unit && !xir_settled_type(function->result))) return XR_XIR_BAD_TYPE;
    int64_t immediate = value->bits;
    XrXirStatus status = string ? settle_literal(artifact, value, &immediate) : XR_XIR_OK;
    uint32_t count = unit ? 1 : 2;
    XrXirBlock *blocks = status == XR_XIR_OK ?
        xir_compile_calloc(&artifact->context, 1, sizeof(*blocks), &status) : NULL;
    XrXirInstruction *instructions = status == XR_XIR_OK ?
        xir_compile_calloc(&artifact->context, count, sizeof(*instructions), &status) : NULL;
    if (status == XR_XIR_OK && (!settle_contract((XrXirProvenance *) artifact->module.provenance, value->function) ||
        (artifact->source_facts && !settle_contract(artifact->source_facts->input, value->function))))
        status = XR_XIR_BAD_STRUCTURE;
    if (status != XR_XIR_OK) {
        xr_compile_resources_free(blocks);
        xr_compile_resources_free(instructions);
        return status;
    }
    *blocks = (XrXirBlock) {.first = 0, .count = count};
    if (!unit) {
        XrXirOp op = string ? XR_XIR_CONST_STRING : function->result == XR_XIR_BOOL ? XR_XIR_CONST_BOOL :
            function->result == XR_XIR_RUNE ? XR_XIR_CONST_RUNE :
            xr_xir_float_bits(function->result) ? XR_XIR_CONST_FLOAT : XR_XIR_CONST_INT;
        instructions[0] = (XrXirInstruction) {.op = op, .type = function->result, .immediate = immediate};
    }
    instructions[count - 1] = (XrXirInstruction) {.op = XR_XIR_RETURN, .type = XR_XIR_UNIT};
    xr_compile_resources_free((void *) function->blocks);
    xr_compile_resources_free((void *) function->instructions);
    xr_compile_resources_free((void *) function->operands);
    function->blocks = blocks;
    function->block_count = 1;
    function->instructions = instructions;
    function->instruction_count = count;
    function->operands = NULL;
    function->operand_count = 0;
    function->error_type = XR_XIR_NEVER;
    settle_type_arguments(artifact, value->function);
    return XR_XIR_OK;
}
