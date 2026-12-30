/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Parallel lanes execute the same closed callback on independent workers.
 */
#include "xxir_parallel_auth.h"
static bool xir_parallel_map_into(const XrXirModule *module, uint32_t target) {
    static const char name[] = "mapInto";
    return xir_parallel_declaration(module, target, name, sizeof(name) - 1, true);
}

static bool xir_parallel_reduce(const XrXirModule *module, uint32_t target) {
    static const char reduce[] = "reduce";
    return xir_parallel_declaration(module, target, reduce, sizeof(reduce) - 1, true);
}

static bool xir_parallel_range_call(const XrXirModule *module, const XrXirInstruction *call) {
    static const char for_each[] = "forEach", map[] = "map";
    if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE && call->op != XR_XIR_FUNCTION_REF) ||
        call->immediate < 0 || (uint64_t)call->immediate >= module->function_count) return false;
    uint32_t target = (uint32_t)call->immediate;
    return xir_parallel_declaration(module, target, for_each, sizeof(for_each) - 1, true) ||
        xir_parallel_declaration(module, target, map, sizeof(map) - 1, true) ||
        xir_parallel_map_into(module, target) || xir_parallel_reduce(module, target) ||
        xir_parallel_plan_method(module, target, for_each, sizeof(for_each) - 1) ||
        xir_parallel_plan_method(module, target, "reduce", sizeof("reduce") - 1) ||
        xir_parallel_plan_method(module, target, map, sizeof(map) - 1) ||
        xir_parallel_plan_method(module, target, "mapInto", sizeof("mapInto") - 1);
}

/* A conversion may widen the public callback type, but it cannot grant
 * permission to run a main or pinned value on an arbitrary worker. */
static const XrXirInstruction *xir_parallel_reference(const XrXirTypes *types,
    const XrXirFunction *f, uint32_t value, bool *thread_bound) {
    while (value >= f->parameter_count && value - f->parameter_count < f->instruction_count) {
        const XrXirInstruction *producer = &f->instructions[value - f->parameter_count];
        const XrXirTypeNode *signature = xr_xir_callable_signature(types, producer->type);
        if (signature && xr_xir_callable_root_level(signature->flags)) *thread_bound = true;
        if (producer->op == XR_XIR_FUNCTION_REF) return producer;
        if ((producer->op != XR_XIR_COPY && producer->op != XR_XIR_FUNCTION_WEAKEN &&
            producer->op != XR_XIR_OWNED_RETAIN) || producer->args[0] >= value) break;
        value = producer->args[0];
    }
    return NULL;
}

/* Private partials must not observe another lane's effects. Check the exact
 * combine body, including otherwise-unused side effects and rootless I/O. */
static bool xir_parallel_pure_scalar(const XrXirFunction *function, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_EQUAL: {
        /* Primitive equality and inequality cannot run user code. */
        XrXirType type = xr_xir_operand_type(function, op->args[0]);
        return type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type);
    }
    case XR_XIR_PLACE_READ: case XR_XIR_PLACE_WRITE:
        return xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_LOCAL;
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_CONST_FLOAT:
    case XR_XIR_COPY: case XR_XIR_SCALAR_COPY: case XR_XIR_CONVERT_NUMBER:
    case XR_XIR_NEG_FLOAT:
    case XR_XIR_ADD_FLOAT: case XR_XIR_SUB_FLOAT: case XR_XIR_MUL_FLOAT: case XR_XIR_DIV_FLOAT:
    case XR_XIR_EQ_FLOAT: case XR_XIR_NE_FLOAT: case XR_XIR_LT_FLOAT: case XR_XIR_LE_FLOAT:
    case XR_XIR_GT_FLOAT: case XR_XIR_GE_FLOAT:
    case XR_XIR_ADD_INT: case XR_XIR_SUB_INT: case XR_XIR_MUL_INT:
    case XR_XIR_DIV_INT: case XR_XIR_REM_INT:
    case XR_XIR_EQ_INT: case XR_XIR_NE_INT: case XR_XIR_LT_INT: case XR_XIR_LE_INT:
    case XR_XIR_GT_INT: case XR_XIR_GE_INT:
    case XR_XIR_AND_INT: case XR_XIR_OR_INT: case XR_XIR_XOR_INT:
    case XR_XIR_SHL_INT: case XR_XIR_SHR_INT:
    case XR_XIR_PHI: case XR_XIR_JUMP: case XR_XIR_BRANCH: case XR_XIR_RETURN:
    case XR_XIR_LOCAL_NEW:
        return true;
    default: return false;
    }
}

static XrXirStatus xir_parallel_pure_combine(const XrXirCompileContext *remaining,
    const XrXirModule *module, uint32_t root) {
    if ((uint64_t)module->function_count * sizeof(uint32_t) > SIZE_MAX) return XR_XIR_BUDGET;
    XrXirStatus status = XR_XIR_OK;
    uint8_t *seen = NULL;
    uint32_t *pending = NULL, count = 0, current = root;
    for (;;) {
        const XrXirFunction *function = &module->functions[current];
        if (!function->block_count) {
            status = XR_XIR_BAD_TYPE;
            break;
        }
        for (uint32_t i = 0; status == XR_XIR_OK && i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (xir_parallel_pure_scalar(function, op)) continue;
            if (op->op != XR_XIR_CALL || op->immediate < 0 || (uint64_t)op->immediate >= module->function_count) {
                status = XR_XIR_BAD_TYPE;
                break;
            }
            if (!pending) {
                pending = xir_compile_alloc(remaining, (size_t)module->function_count * sizeof(*pending), &status);
                if (!pending) break;
                seen = xir_compile_calloc(remaining, module->function_count, 1, &status);
                if (!seen) break;
                seen[root] = 1;
            }
            uint32_t target = (uint32_t)op->immediate;
            if (!seen[target]) {
                seen[target] = 1;
                pending[count++] = target;
            }
        }
        if (status != XR_XIR_OK || !count) break;
        current = pending[--count];
    }
    xr_compile_resources_free(seen);
    xr_compile_resources_free(pending);
    return status;
}

static XrXirStatus xir_parallel_value(const XrXirCompileContext *remaining,
    const XrXirModule *module, const XrXirEffects *effects, uint32_t function,
    uint32_t operand, bool combine, XrXirDiagnosticReason *reason) {
    const XrXirFunction *caller = &module->functions[function];
    bool thread_bound = false;
    const XrXirInstruction *reference = xir_parallel_reference(module->types, caller, operand, &thread_bound);
    if (!reference || reference->immediate < 0 || (uint64_t)reference->immediate >= module->function_count)
        return XR_XIR_BAD_TYPE;
    if (reference->args[0] > caller->operand_count || reference->args[1] > caller->operand_count - reference->args[0])
        return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeNode *signature = xr_xir_callable_signature(module->types, xr_xir_operand_type(caller, operand));
    const uint32_t callee = (uint32_t)reference->immediate;
    *reason = XR_XIR_DIAGNOSTIC_PARALLEL_EFFECT;
    XrXirStatus read = xir_effects_parallel_verify(remaining, effects, callee);
    if (read != XR_XIR_OK) return read;
    if (!signature || !(signature->flags & XR_XIR_CALLABLE_NO_SUSPEND) || signature->element != XR_XIR_NEVER ||
        (signature->flags & (XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_C_ABI)) ||
        xr_xir_function_body_error(module, callee) != XR_XIR_NEVER) return XR_XIR_BAD_TYPE;
    if (combine) {
        *reason = XR_XIR_DIAGNOSTIC_PARALLEL_COMBINE;
        XrXirStatus status = xir_parallel_pure_combine(remaining, module, callee);
        if (status != XR_XIR_OK) return status;
    }
    *reason = XR_XIR_DIAGNOSTIC_PARALLEL_CAPTURE;
    XrXirProofContext context = {module, {XR_XIR_CONTEXT_FUNCTION, function, 0}};
    for (uint32_t p = 0; p < reference->args[1]; ++p) {
        XrXirType capture = xr_xir_operand_type(caller, caller->operands[reference->args[0] + p]);
        if (xr_xir_type_is_cell(module->types, capture)) return XR_XIR_BAD_TYPE;
        XrXirStatus status = xr_xir_compile_type_markers_prove(remaining, &context, capture, XR_XIR_CONSTRAINT_SENDABLE);
        if (status != XR_XIR_OK) return status;
    }
    if (thread_bound) {
        *reason = XR_XIR_DIAGNOSTIC_PARALLEL_THREAD;
        return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

static XrXirStatus xir_parallel_callback(const XrXirCompileContext *remaining,
    const XrXirModule *module, const XrXirEffects *effects, uint32_t function,
    const XrXirInstruction *call, XrXirDiagnosticReason *reason) {
    const XrXirFunction *caller = &module->functions[function];
    uint32_t target = (uint32_t)call->immediate;
    bool plan_reduce = xir_parallel_plan_method(module, target, "reduce", sizeof("reduce") - 1);
    bool reduce = plan_reduce || xir_parallel_reduce(module, target);
    bool plan_into = xir_parallel_plan_method(module, target, "mapInto", sizeof("mapInto") - 1);
    bool plan = plan_reduce || plan_into ||
        xir_parallel_plan_method(module, target, "forEach", sizeof("forEach") - 1) ||
        xir_parallel_plan_method(module, target, "map", sizeof("map") - 1);
    bool into = plan_into || xir_parallel_map_into(module, target);
    uint32_t callback = plan_reduce || plan_into ? 3u : reduce || plan || into ? 2u : 1u;
    uint32_t expected_count = reduce ? 5 : into ? 4 : 3;
    uint32_t first, count;
    if (!xr_xir_direct_argument_range(call, &first, &count) || count != expected_count ||
        first > caller->operand_count || count > caller->operand_count - first)
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_parallel_value(remaining, module, effects, function,
        caller->operands[first + callback], false, reason);
    if (status != XR_XIR_OK || !reduce) return status;
    *reason = XR_XIR_DIAGNOSTIC_PARALLEL_CALLBACK;
    return xir_parallel_value(remaining, module, effects, function, caller->operands[first + callback + 1], true, reason);
}
