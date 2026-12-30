/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * A reduction runs its combine function in an order that no program chooses,
 * so that function must be known and free of side effects.
 */
#include "xxir_parallel_auth.h"
static bool xir_reduce_call(const XrXirModule *module, const XrXirInstruction *call) {
    static const char name[] = "reduce";
    if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE && call->op != XR_XIR_FUNCTION_REF) ||
        call->immediate < 0 || (uint64_t)call->immediate >= module->function_count) return false;
    return xir_parallel_declaration(module, (uint32_t)call->immediate, name, sizeof(name) - 1, true) ||
        xir_parallel_plan_method(module, (uint32_t)call->immediate, name, sizeof(name) - 1);
}

/* The function that a value was made from. */
static const XrXirInstruction *xir_reduce_reference(const XrXirFunction *f, uint32_t value) {
    while (value >= f->parameter_count && value - f->parameter_count < f->instruction_count) {
        const XrXirInstruction *producer = &f->instructions[value - f->parameter_count];
        if (producer->op == XR_XIR_FUNCTION_REF) return producer;
        if ((producer->op != XR_XIR_COPY && producer->op != XR_XIR_FUNCTION_WEAKEN &&
            producer->op != XR_XIR_OWNED_RETAIN) || producer->args[0] >= value) break;
        value = producer->args[0];
    }
    return NULL;
}

/* Private partials must not observe another lane's effects. Check the exact
 * combine body, including otherwise-unused side effects and rootless I/O. */
static bool xir_reduce_pure_scalar(const XrXirFunction *function, const XrXirInstruction *op) {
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

static XrXirStatus xir_reduce_pure_combine(const XrXirCompileContext *remaining,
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
            if (xir_reduce_pure_scalar(function, op)) continue;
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

static XrXirStatus xir_reduce_combine(const XrXirCompileContext *remaining, const XrXirModule *module,
    uint32_t function, const XrXirInstruction *call, XrXirDiagnosticReason *reason) {
    const XrXirFunction *caller = &module->functions[function];
    const bool plan = xir_parallel_plan_method(module, (uint32_t)call->immediate, "reduce", sizeof("reduce") - 1);
    const uint32_t combine = plan ? 4 : 3;
    uint32_t first, count;
    if (!xr_xir_direct_argument_range(call, &first, &count) || count != 5 ||
        first > caller->operand_count || count > caller->operand_count - first)
        return XR_XIR_BAD_STRUCTURE;
    *reason = XR_XIR_DIAGNOSTIC_REDUCE_UNKNOWN;
    const XrXirInstruction *reference = xir_reduce_reference(caller, caller->operands[first + combine]);
    if (!reference || reference->immediate < 0 || (uint64_t)reference->immediate >= module->function_count)
        return XR_XIR_BAD_TYPE;
    *reason = XR_XIR_DIAGNOSTIC_REDUCE_COMBINE;
    return xir_reduce_pure_combine(remaining, module, (uint32_t)reference->immediate);
}
