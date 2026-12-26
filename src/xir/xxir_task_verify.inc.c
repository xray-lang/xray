/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_task_verify.inc.c - Authentic direct Task boundary obligations
 *
 * KEY CONCEPT:
 *   A concrete caller cannot repair missing definition-site worker bounds.
 */
static XrXirStatus task_go_shape(const XrXirModule *module, const XrXirInstruction *op) {
    const XrXirTypeNode *task = xr_xir_type_node(module->types, op->type);
    if (!xr_xir_function_has_go_role(module, (uint32_t)op->immediate) ||
        !task || task->kind != XR_XIR_TYPE_TASK) return XR_XIR_BAD_TYPE;
    uint32_t callee = (uint32_t)op->immediate;
    const XrXirFunction *function = &module->functions[callee];
    if (module->stage == XR_XIR_LOWERED) {
        if (!xr_xir_task_result_shape(module->types, function->result))
            return XR_XIR_UNSUPPORTED;
        for (uint32_t p = 0; p < function->parameter_count; ++p) {

            if (!xr_xir_task_parameter_supported(module->types, function->parameters[p]))
                return XR_XIR_UNSUPPORTED;
        }
    }
    return XR_XIR_OK;
}

/* What a call hands to a body that runs on a task of its own. */
XR_FUNC XrXirStatus xir_compile_task_arguments_verified(const XrXirCompileContext *remaining,
    const XrXirModule *module, uint32_t callee) {
    const XrXirFunction *function = &module->functions[callee];
    const XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, callee, 0}};
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t p = 0; status == XR_XIR_OK && p < function->parameter_count; ++p)
        status = xr_xir_compile_type_markers_prove(remaining, &proof, function->parameters[p],
            XR_XIR_CONSTRAINT_SENDABLE);
    return status;
}
/* The physical GO role and exact call shape precede numeric collection.
 * Transfer permissions follow the lifetime verdict and still use the original
 * declaration's constraints, independently of concrete caller arguments. */
XR_FUNC XrXirStatus xir_compile_task_transfer_verified(const XrXirCompileContext *remaining,
    const XrXirModule *module, uint32_t callee, bool transfer) {
    if (!xir_compile_context_valid(remaining) || !module || !module->functions || callee>=module->function_count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *function=&module->functions[callee];
    XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, callee, 0}};
    XrXirStatus status = xr_xir_compile_type_markers_prove(remaining, &proof, function->result,
        XR_XIR_CONSTRAINT_SENDABLE);
    if (status==XR_XIR_OK) status=xr_xir_compile_type_markers_prove(remaining,&proof,function->error_type,
        XR_XIR_CONSTRAINT_ERROR | XR_XIR_CONSTRAINT_SENDABLE);
    return transfer && status == XR_XIR_OK ? xir_compile_task_arguments_verified(remaining, module, callee) : status;
}
static XrXirType task_await_result(const XrXirModule *module, const XrXirFunction *function,
    const XrXirInstruction *op) {
    XrXirType receiver = xr_xir_operand_type(function, op->args[0]);
    switch (op->op) {
    case XR_XIR_SCOPE_JOIN: case XR_XIR_ITERATOR_CLOSE: return XR_XIR_UNIT;
    case XR_XIR_ITERATOR_HAS_NEXT: return XR_XIR_BOOL;
    case XR_XIR_TASK_AWAIT: case XR_XIR_TASK_TIMEOUT: return xr_xir_task_element(module->types, receiver);
    default: return xr_xir_iterator_element(module->types, receiver);
    }
}
